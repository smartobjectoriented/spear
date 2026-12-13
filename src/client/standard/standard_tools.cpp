/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Read-only model tools scoped to the operator-pinned standard bindings.
 *
 * search, fetch, cite and get_structure answer from the bound standards and
 * from nothing else; a refusal comes back as data the model can act on.
 */

#include <math.h>

#include <client/standard/standard_tools.h>

#include <client/evidence/evidence_graph.h>
#include <client/evidence/evidence_handles.h>
#include <client/harness/tool_registry.h>
#include <client/harness/tool_router.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>
#include <client/standard/standard_retrieval.h>
#include <client/standard/standard_schema.h>
#include <client/standard/standard_store.h>
#include <client/standard/standard_structure_access.h>
#include <client/standard/standard_vector_index.h>

SP_EXC_DEFINE(StandardConfigurationError, RuntimeError);
SP_EXC_DEFINE(StandardToolRefusal, RuntimeError);

/* The shape the canonical corpus hands out. */

#define SOURCE_ID_PATTERN "^std-[0-9a-f]{32}$"

/*
 * How much of a neighbour or a parent is worth showing beside the unit that
 * was asked for: enough to recognise it, never enough to crowd out the text.
 */

#define CONTEXT_PREVIEW_CHARS 240

/*
 * Identifiers that name parts of an approved structure. They are real
 * identifiers, just not for this tool, so a caller holding one is told where
 * it does belong.
 */

static const char *const structure_prefixes[] = { "bit-", "bfd-", "fld-", "pkg-", "vgr-" };

/**
 * @brief Gives the names of the model tools this module registers.
 *
 * @return The set "standard.search", "standard.fetch", "standard.cite" and
 *         "standard.get_structure"; it must not be modified.
 */

const struct sp_set *standard_tools_standard_tool_names(void)
{
	static struct sp_set *names;

	if (!names)
		names = sp_set_of("standard.search", "standard.fetch", "standard.cite",
				  "standard.get_structure", NULL);

	return names;
}

/**
 * @brief Gives the fetch output budget, named once.
 *
 * The spec and the renderer must agree, or the renderer fills a window the
 * policy then cuts.
 *
 * @return The policy of standard.fetch.
 */

static struct tool_result_policy *fetch_policy(void)
{
	static struct tool_result_policy *policy;

	if (!policy)
		policy = tool_result_policy_new(4000, true, 1800);

	return policy;
}

/**
 * @brief Writes a value the way str() writes it.
 *
 * @param v  Value; NULL is None.
 * @return The text.
 */

static const char *text_of(const sp_val *v)
{
	if (spv_is_str(v))
		return spv_as_str(v);

	return spv_to_str(v);
}

/**
 * @brief Converts a value the way int() converts it.
 *
 * @param v    Value to convert.
 * @param out  Receives the integer.
 * @return 0, or -1 with a pending error.
 * @exception ValueError for a text that is not an integer, or NaN.
 * @exception OverflowError for an infinity.
 * @exception TypeError for None, a list or a dict.
 */

static int int_of(const sp_val *v, int64_t *out)
{
	double f;

	switch (spv_kind(v)) {
	case SPV_BOOL:
	case SPV_INT:
		*out = spv_as_int(v, 0);

		return 0;
	case SPV_FLOAT:
		f = spv_as_float(v, 0);

		if (isnan(f))
			return SP_RAISE_INT(&ValueError, "cannot convert float NaN to integer");

		if (isinf(f))
			return SP_RAISE_INT(&OverflowError,
					    "cannot convert float infinity to integer");

		*out = (int64_t)trunc(f);

		return 0;
	case SPV_STR:
		if (sp_parse_int(spv_as_str(v), out))
			return 0;

		return SP_RAISE_INT(&ValueError, "invalid literal for int() with base 10: %s",
				    sp_repr(spv_as_str(v)));
	default:
		break;
	}

	return SP_RAISE_INT(&TypeError, "int() argument must be a string, a bytes-like object "
			    "or a real number, not '%s'",
			    spv_is_none(v) ? "NoneType" : spv_is_list(v) ? "list" : "dict");
}

/**
 * @brief Gives the first text unless it is empty, as `a or b` does.
 *
 * @param a  Preferred text; NULL or "" falls through.
 * @param b  Fallback.
 * @return a or b.
 */

static const char *or_str(const char *a, const char *b)
{
	return sp_empty(a) ? b : a;
}

/**
 * @brief Gives the retrieval identity a binding is held to.
 *
 * @param binding  Binding.
 * @return Its retrieval fingerprint, else its lexical index fingerprint.
 */

static const char *retrieval_identity(const struct standard_binding *binding)
{
	return or_str(binding->retrieval_fingerprint, binding->index_fingerprint);
}

/**
 * @brief Links a fetched table caption to the row units beside it.
 *
 * Conservative: a neighbour joins only if it is shaped like a row of a
 * table. Adjacency alone would attach the paragraph after the table.
 *
 * @param fetched  Structured fetch result.
 * @return `fetched` itself, or a copy carrying "table_rows".
 */

static sp_val *attach_table_rows(sp_val *fetched)
{
	sp_val *unit = spv_get(fetched, "unit");
	sp_val *neighbours = spv_get(fetched, "neighbors");
	sp_val *units, *rows = NULL, *found;
	struct sp_vec *tables;

	if (!spv_is_dict(unit) || !evidence_graph_is_caption(unit))
		return fetched;

	units = spv_list();
	spv_append(units, unit);

	for (size_t i = 0; spv_is_list(neighbours) && i < spv_len(neighbours); i++) {
		if (spv_is_dict(spv_at(neighbours, (int64_t)i)))
			spv_append(units, spv_at(neighbours, (int64_t)i));
	}

	tables = evidence_graph_tables_in(units);

	if (tables->len)
		rows = SP_VEC_AT(struct table, tables, 0)->rows;

	if (!spv_truthy(rows))
		return fetched;

	found = spv_copy(fetched);
	spv_set(found, "table_rows", rows);

	return found;
}

/**
 * @brief Decides the retrieval mode of one search.
 *
 * SPEAR_STANDARD_RETRIEVAL_MODE wins, so one session can try another mode
 * without rewriting what the document records; else the document's own
 * mode; else "hybrid". An exported-but-empty variable counts as unset. A
 * misspelled one is an error: falling back to hybrid would quietly
 * re-enable the fusion the variable was typed to switch off.
 *
 * @param declared  Mode the bound document records; NULL or "" for none.
 * @return The variable's mode in lower case, else `declared` as given, else
 *         "hybrid"; NULL with a pending error.
 * @exception StandardConfigurationError when the variable is set to
 *            something that is not a retrieval mode.
 */

const char *standard_tools_configured_mode(const char *declared)
{
	const char *configured = sp_env_get("SPEAR_STANDARD_RETRIEVAL_MODE", NULL);
	const char *fallback = or_str(declared, "hybrid");
	const struct sp_strv *modes = standard_store_retrieval_modes();
	char *mode;

	if (!configured)
		return fallback;

	mode = sp_lower(sp_strip(configured));

	/* Exported-but-empty is how a shell unsets one. */

	if (!*mode)
		return fallback;

	if (!sp_strv_contains(modes, mode))
		return static_cast<const char*>(sp_raise(&StandardConfigurationError,
				"SPEAR_STANDARD_RETRIEVAL_MODE=%s is not a retrieval mode; "
				"expected one of %s",
				sp_repr(configured), sp_join(", ", modes)));

	return mode;
}

/**
 * @brief Renders one neighbour or parent: what it is, then as much as fits.
 *
 * @param unit  The unit, a dict.
 * @return The line, with the text on a second line when there is any.
 */

static char *unit_line(const sp_val *unit)
{
	sp_val *raw = spv_get(unit, "text");
	sp_val *rendered = spv_get(unit, "citation_rendered");
	char *text = sp_join(" ", sp_split(spv_truthy(raw) ? text_of(raw) : "", NULL));
	const char *citation;

	if (spv_truthy(rendered))
		citation = text_of(rendered);
	else
		citation = sp_fmt("source %s", text_of(spv_get(unit, "source_id")));

	if (sp_cplen(text) > CONTEXT_PREVIEW_CHARS)
		text = sp_cat(sp_rstrip(sp_cpslice(text, 0, CONTEXT_PREVIEW_CHARS)), " […]", NULL);

	if (*text)
		return sp_fmt("- %s\n  %s", citation, text);

	return sp_fmt("- %s", citation);
}

/**
 * @brief Reads `d.get(key, dflt)` and writes it as str() does.
 *
 * @param d     Dict to read.
 * @param key   Key.
 * @param dflt  Text when the key is absent.
 * @return The value as text; "None" for a key holding None.
 */

static const char *get_text(const sp_val *d, const char *key, const char *dflt)
{
	if (!spv_has(d, key))
		return dflt;

	return text_of(spv_get(d, key));
}

/**
 * @brief Formats the marker that says the unit's text was cut.
 *
 * @param start  First character shown.
 * @param end    Character after the last one shown.
 * @param total  Characters of the whole text.
 * @return The marker.
 */

static char *incomplete_marker(int64_t start, int64_t end, int64_t total)
{
	return sp_fmt("[INCOMPLETE: characters %lld-%lld of %lld of this unit's text. The rest "
		      "has NOT been shown and must not be guessed at. To read it, call "
		      "standard.fetch again with the same source_id and text_offset=%lld]",
		      (long long)start, (long long)end, (long long)total, (long long)end);
}

/**
 * @brief Measures the core and some candidate lines joined by newlines.
 *
 * @param core   The rendering kept in any case.
 * @param lines  Lines that would follow it.
 * @return Code points of the joined text.
 */

static int64_t joined_length(const char *core, const struct sp_strv *lines)
{
	int64_t total = (int64_t)sp_cplen(core);

	for (size_t i = 0; i < lines->len; i++)
		total += 1 + (int64_t)sp_cplen(lines->items[i]);

	return total;
}

/**
 * @brief Renders one fetched unit as the model is shown it, by priority.
 *
 * The text that was asked for comes first and comes whole; its citation
 * follows; parent, table rows, neighbours and cross-references get what is
 * left and are dropped before they could push the text out. A text that
 * does not fit is cut with a visible marker naming the offset to resume at.
 * The structured result itself is unchanged.
 *
 * @param fetched      Structured fetch result (dict with "unit", "citation"
 *                     and the optional context lists).
 * @param budget       Characters the rendering may take.
 * @param text_offset  Character of the unit's text to resume at; 0 for the
 *                     start. Clamped to the text.
 * @return The rendering.
 */

char *standard_tools_render_fetch_for_model(const sp_val *fetched, int64_t budget,
					    int64_t text_offset)
{
	sp_val *unit = spv_get(fetched, "unit");
	sp_val *citation = spv_get(fetched, "citation");
	sp_val *raw = spv_get(unit, "text"), *section_value;
	const char *full = spv_truthy(raw) ? text_of(raw) : "";
	int64_t total = (int64_t)sp_cplen(full);
	int64_t offset = text_offset < total ? text_offset : total;
	const char *section, *page, *source, *body, *citation_line, *core;
	const char *omitted = "- […] further entries omitted; the text above is complete";
	struct sp_strv *parts, *extras;
	int64_t overhead, room;
	char *header;

	static const char *const labels[] = {
		"PARENT", "TABLE ROWS belonging to this table", "NEIGHBOURS in the same section",
		"CROSS-REFERENCES",
	};
	static const char *const keys[] = {
		NULL, "table_rows", "neighbors", "resolved_cross_references",
	};

	if (offset < 0)
		offset = 0;

	if (!spv_is_dict(unit))
		unit = spv_dict();

	if (!spv_is_dict(citation))
		citation = spv_dict();

	section_value = spv_get(unit, "section");

	if (!spv_truthy(section_value))
		section_value = spv_get(citation, "section");

	section = spv_truthy(section_value) ? text_of(section_value) : "?";
	page = spv_has(unit, "page") ? text_of(spv_get(unit, "page"))
				     : get_text(citation, "page", "?");
	source = spv_has(unit, "source_id") ? text_of(spv_get(unit, "source_id"))
					    : get_text(citation, "source_id", "?");
	header = sp_fmt("%s %s §%s, p.%s, source %s", get_text(citation, "standard_id", "?"),
			get_text(citation, "revision", "?"), section, page, source);

	if (offset)
		header = sp_fmt("%s — continued from character %lld of %lld", header,
				(long long)offset, (long long)total);

	body = sp_cpslice(full, offset, SP_END);
	citation_line = sp_fmt("CITATION: %s", get_text(citation, "rendered", header));

	/*
	 * The core is the header, the text and the citation: it is never traded
	 * away for context. Everything the marker and the citation need is
	 * measured before deciding how much text fits, so the marker can never
	 * be the thing that gets cut.
	 */

	overhead = (int64_t)sp_cplen(header) + (int64_t)sp_cplen(citation_line) +
		   (int64_t)sp_cplen(incomplete_marker(offset, total, total)) + 8;
	room = budget - overhead;

	if (room > 0 && room < (int64_t)sp_cplen(body)) {
		char *shown = sp_rstrip(sp_cpslice(body, 0, room));
		int64_t next = offset + (int64_t)sp_cplen(shown);

		parts = sp_strv_of(header, "", shown, "", incomplete_marker(offset, next, total),
				   "", citation_line, NULL);
	} else {
		parts = sp_strv_of(header, "", body, "", citation_line, NULL);
	}

	core = sp_join("\n", parts);
	extras = sp_strv_new();

	/*
	 * Whatever room is left, and not one character more: every addition is
	 * measured against the rendering it would actually produce.
	 */

	for (size_t g = 0; g < SP_ARRAY_LEN(labels); g++) {
		const char *label = sp_fmt("%s:", labels[g]);
		struct sp_strv *group = sp_strv_new();
		sp_val *items;

		if (!keys[g]) {
			items = spv_list();

			if (spv_truthy(spv_get(fetched, "parent")))
				spv_append(items, spv_get(fetched, "parent"));
		} else {
			items = spv_get(fetched, keys[g]);
		}

		for (size_t i = 0; spv_is_list(items) && i < spv_len(items); i++) {
			sp_val *item = spv_at(items, (int64_t)i);
			struct sp_strv *candidate;
			char *line;

			if (!spv_is_dict(item))
				continue;

			line = unit_line(item);
			candidate = sp_strv_copy(extras);
			sp_strv_push(candidate, "");
			sp_strv_push(candidate, label);
			sp_strv_extend(candidate, group);
			sp_strv_push(candidate, line);

			if (joined_length(core, candidate) <= budget) {
				sp_strv_push(group, line);
				continue;
			}

			if (group->len) {
				sp_strv_pop(candidate, -1);
				sp_strv_push(candidate, omitted);

				if (joined_length(core, candidate) <= budget)
					sp_strv_push(group, omitted);
			}

			break;
		}

		if (group->len) {
			struct sp_strv *candidate = sp_strv_copy(extras);

			sp_strv_push(candidate, "");
			sp_strv_push(candidate, label);
			sp_strv_extend(candidate, group);

			if (joined_length(core, candidate) <= budget)
				extras = candidate;
		}
	}

	if (!extras->len)
		return (char *)core;

	sp_strv_insert(extras, 0, core);

	return sp_join("\n", extras);
}

/**
 * @brief Keeps a context item only when its source shows in the rendering.
 *
 * @param item      Item of the fetch result.
 * @param rendered  What the model was shown.
 * @return A copy with the preview the rendering gave; NULL when dropped.
 */

static sp_val *kept_item(const sp_val *item, const char *rendered)
{
	sp_val *source = spv_get(item, "source_id"), *raw, *copy;
	const char *source_id;
	char *text;

	if (!spv_is_dict(item))
		return NULL;

	source_id = spv_truthy(source) ? text_of(source) : "";

	if (*source_id && !sp_contains(rendered, source_id))
		return NULL;

	copy = spv_copy(item);
	raw = spv_get(item, "text");
	text = sp_join(" ", sp_split(spv_truthy(raw) ? text_of(raw) : "", NULL));
	spv_set_str(copy, "text", sp_rstrip(sp_cpslice(text, 0, CONTEXT_PREVIEW_CHARS)));

	return copy;
}

/**
 * @brief Cuts a fetch result back to the part the model was actually shown.
 *
 * The guards read evidence as structured units while the model reads the
 * rendering. This gives the structured result reduced to that rendering:
 * the unit's text as far as it was shown, and the parent, rows, neighbours
 * and cross-references the rendering kept, each with its preview.
 *
 * @param fetched   Structured fetch result (dict).
 * @param rendered  What standard_tools_render_fetch_for_model() gave for it.
 * @return A new dict; `fetched` is left as it was.
 */

sp_val *standard_tools_shown_fetch(const sp_val *fetched, const char *rendered)
{
	static const char *const keys[] = { "table_rows", "neighbors",
					    "resolved_cross_references" };
	sp_val *shown = spv_copy(fetched);
	sp_val *unit = spv_get(fetched, "unit"), *raw;
	const char *full;
	struct sp_match *cut, *continued;

	unit = spv_is_dict(unit) ? spv_copy(unit) : spv_dict();
	raw = spv_get(unit, "text");
	full = spv_truthy(raw) ? text_of(raw) : "";
	cut = sp_re_search_p("\\[INCOMPLETE: characters (\\d+)-(\\d+) of \\d+", 0, rendered);
	continued = sp_re_search_p("continued from character (\\d+) of \\d+", 0, rendered);

	if (cut)
		spv_set_str(unit, "text", sp_cpslice(full, sp_to_int(sp_match_group(cut, 1)),
						     sp_to_int(sp_match_group(cut, 2))));
	else if (continued)
		spv_set_str(unit, "text",
			    sp_cpslice(full, sp_to_int(sp_match_group(continued, 1)), SP_END));

	spv_set(shown, "unit", unit);
	spv_set(shown, "parent", kept_item(spv_get(fetched, "parent"), rendered));

	for (size_t k = 0; k < SP_ARRAY_LEN(keys); k++) {
		sp_val *items = spv_get(fetched, keys[k]);
		sp_val *list = spv_list();

		for (size_t i = 0; spv_is_list(items) && i < spv_len(items); i++) {
			sp_val *item = kept_item(spv_at(items, (int64_t)i), rendered);

			if (item)
				spv_append(list, item);
		}

		spv_set(shown, keys[k], list);
	}

	return shown;
}

/**
 * @brief Says how to get a handle again after one from another turn.
 *
 * The way forward is not a different id but a retrieval: the question being
 * asked now decides what evidence answers it.
 *
 * @return The recovery dict.
 */

static sp_val *stale_handle_recovery(void)
{
	return spv_dict_of(
		"how", spv_str("call standard.search for what this question needs; every "
			       "result carries a source_id that can then be fetched"),
		"why", spv_str("a source_id is good for the turn that retrieved it; one carried "
			       "over from an earlier turn says nothing about this question"),
		"source_id_form", spv_str("std-<32 hex>"), NULL);
}

/**
 * @brief Says how a caller comes by a source id at all.
 *
 * @return The recovery dict.
 */

static sp_val *source_recovery(void)
{
	return spv_dict_of(
		"how", spv_str("call standard.search; every result carries the source_id to "
			       "fetch or cite"),
		"source_id_form", spv_str("std-<32 hex>"),
		"structure_identifiers_belong_to", spv_str("standard.get_structure"), NULL);
}

/**
 * @brief Raises a StandardToolRefusal with its payload.
 *
 * @param reason    One of the STANDARD_TOOLS_* refusal reasons.
 * @param detail    What to tell the caller; NULL or "" repeats the reason.
 * @param recovery  Dict saying how to proceed; NULL for none.
 * @return Always NULL, with the refusal pending.
 * @exception StandardToolRefusal always.
 * @exception ValueError when `recovery` is neither NULL nor a dict.
 */

void *standard_tool_refusal_raise(const char *reason, const char *detail,
				  const sp_val *recovery)
{
	const char *said = or_str(detail, reason);
	sp_val *copy;

	if (!spv_truthy(recovery))
		copy = spv_dict();
	else if (spv_is_dict(recovery))
		copy = spv_copy(recovery);
	else if (spv_is_str(recovery))
		return sp_raise(&ValueError, "dictionary update sequence element #0 has length "
				"1; 2 is required");
	else
		return sp_raise(&ValueError, "dictionary update sequence element #0 is not a "
				"sequence");

	return sp_raise_with(&StandardToolRefusal,
			     spv_dict_of("reason", spv_str(reason), "detail", spv_str(said),
					 "recovery", copy, NULL),
			     "%s", said);
}

/**
 * @brief Gives a refusal as the data the model is handed.
 *
 * @param payload  Payload of a StandardToolRefusal (sp_err_payload()).
 * @return Dict with "error" and "detail", and "recovery" when there is one.
 */

sp_val *standard_tool_refusal_to_dict(const sp_val *payload)
{
	sp_val *found = spv_dict_of("error", spv_copy(spv_get(payload, "reason")),
				    "detail", spv_copy(spv_get(payload, "detail")), NULL);

	if (spv_truthy(spv_get(payload, "recovery")))
		spv_set(found, "recovery", spv_get(payload, "recovery"));

	return found;
}

/**
 * @brief Dumps a value as the tools answer: sorted keys, unescaped text.
 *
 * @param value  Value to dump.
 * @return The JSON text; NULL with a pending error.
 */

static char *dump(const sp_val *value)
{
	return sp_json_dumps_ex(value, SP_JSON_UNICODE | SP_JSON_SORT_KEYS, -1);
}

/**
 * @brief Hands a refusal back as data, so a caller can branch on it.
 *
 * @param payload  Payload of the StandardToolRefusal.
 * @return The result.
 */

static struct tool_handler_result *refused(const sp_val *payload)
{
	struct tool_handler_result *result;
	char *text = dump(standard_tool_refusal_to_dict(payload));

	if (!text)
		return NULL;

	result = tool_handler_result_new(text);
	result->metadata = spv_dict_of(
		"standard_event", spv_str("standard_tool_refused"),
		"standard_refusal", spv_copy(spv_get(payload, "reason")), NULL);

	return result;
}

/**
 * @brief Refuses a handle this turn did not retrieve.
 *
 * Checked before the store is consulted and by every operation that
 * dereferences a handle: answering "no such unit" for an absent id and
 * "stale" for a present one would tell anyone asking twice which ids exist.
 *
 * @param context    Execution context of the call.
 * @param source_id  The handle.
 * @return 0, or -1 with a StandardToolRefusal pending.
 */

static int require_owned(struct tool_execution_context *context, const char *source_id)
{
	if (context->cache && !evidence_handles_owns(context->cache, source_id)) {
		standard_tool_refusal_raise(STANDARD_TOOLS_STALE_EVIDENCE_HANDLE,
					    "that source id was not issued during this turn",
					    stale_handle_recovery());

		return -1;
	}

	return 0;
}

/**
 * @brief Gives the one identifier form fetch and cite accept.
 *
 * @param arguments  The call's arguments.
 * @return The source id; NULL with a StandardToolRefusal pending.
 */

static const char *source_id_of(const sp_val *arguments)
{
	sp_val *supplied = spv_get(arguments, "source_id");
	const char *text, *detail;
	bool structural = false;

	if (!supplied)
		return static_cast<const char*>(standard_tool_refusal_raise(STANDARD_TOOLS_INVALID_SOURCE_ID,
						   "no source_id was given", source_recovery()));

	text = text_of(supplied);

	if (sp_re_fullmatch_p(SOURCE_ID_PATTERN, 0, text))
		return text;

	for (size_t i = 0; i < SP_ARRAY_LEN(structure_prefixes); i++)
		structural = structural || sp_startswith(text, structure_prefixes[i]);

	if (structural)
		detail = "that identifier names part of an approved structure, not a canonical "
			 "source unit; structure identifiers are answered by "
			 "standard.get_structure";
	else
		detail = "that is not a canonical source id; a source id is 'std-' followed by "
			 "32 hex digits, and only standard.search hands them out";

	return static_cast<const char*>(standard_tool_refusal_raise(STANDARD_TOOLS_INVALID_SOURCE_ID, detail,
					   source_recovery()));
}

/**
 * @brief Builds one standard tool spec.
 *
 * @param name         Tool name, also its handler key.
 * @param description  Model-facing description.
 * @param schema       Input schema.
 * @param policy       Result policy; NULL for the default.
 * @return The spec; NULL with a pending error.
 */

static struct tool_spec *standard_spec(const char *name, const char *description,
				       sp_val *schema, const struct tool_result_policy *policy)
{
	struct tool_spec_opts opts = {
		.result_policy = policy,
		.roles = sp_set_of("main", NULL),
		.handler_key = name,
	};

	return tool_spec_new(name, description, schema, TOOL_CATEGORY_RETRIEVAL,
			     TOOL_MUTABILITY_READ_ONLY, NULL, NULL, &opts);
}

/**
 * @brief Gives the schema properties every tool takes to name a binding.
 *
 * @param properties  Dict to add "standard_id" and "revision" to.
 * @return `properties`.
 */

static sp_val *with_binding_properties(sp_val *properties)
{
	spv_set(properties, "standard_id", spv_dict_of(
		"type", spv_str("string"),
		"description", spv_str("optional; one of the bound standards. Omitted, search "
				       "covers every bound standard and the other tools use the "
				       "one that holds the source"), NULL));
	spv_set(properties, "revision", spv_dict_of(
		"type", spv_str("string"),
		"description", spv_str("optional; must equal that standard's bound revision"),
		NULL));

	return properties;
}

/**
 * @brief Declares the four standard tools.
 *
 * @return Vector of `struct tool_spec *`: search, fetch, get_structure and
 *         cite, in that order.
 */

struct sp_vec *standard_tools_standard_tool_specs(void)
{
	sp_val *string = spv_dict_of("type", spv_str("string"), NULL);
	struct sp_vec *specs = sp_vec_new();
	struct tool_spec *spec;
	sp_val *properties;

	properties = with_binding_properties(spv_dict_of(
		"query", string, "section", string,
		"limit", spv_dict_of("type", spv_str("integer"), NULL), NULL));
	spec = standard_spec(
		"standard.search",
		"Search the bound standards (the active one and any companions) using local "
		"hybrid retrieval. Returns bounded canonical snippets, each with its standard and "
		"a stable source ID.",
		spv_dict_of("type", spv_str("object"), "properties", properties,
			    "required", spv_list_of(1, spv_str("query")), NULL),
		tool_result_policy_new(8000, true, 4000));

	if (!spec)
		return NULL;

	sp_vec_push(specs, spec);
	properties = with_binding_properties(spv_dict_of(
		"source_id", string,
		"include_parent", spv_dict_of("type", spv_str("boolean"), NULL),
		"text_offset", spv_dict_of(
			"type", spv_str("integer"),
			"description", spv_str("resume the unit's text at this character; only "
					       "for a unit reported INCOMPLETE"), NULL), NULL));
	spec = standard_spec(
		"standard.fetch",
		"Read the normative text. Fetches one canonical source unit from the currently "
		"bound standard/revision with its page, section, hierarchy and parent context. "
		"EVERY unit it returns -- the unit itself, its parent and each neighbour -- "
		"already carries `citation_rendered`, the finished citation string. Quote it "
		"directly; do NOT call standard.cite for a unit whose citation is already in "
		"your context.",
		spv_dict_of("type", spv_str("object"), "properties", properties,
			    "required", spv_list_of(1, spv_str("source_id")), NULL),
		fetch_policy());

	if (!spec)
		return NULL;

	sp_vec_push(specs, spec);
	properties = with_binding_properties(spv_dict_of(
		"definition_id", string, "source_candidate_id", string,
		"require_structurally_complete", spv_dict_of("type", spv_str("boolean"), NULL),
		NULL));
	spec = standard_spec(
		"standard.get_structure",
		"Return a human-approved bitfield structure from the bound standard: its words, "
		"and each field's label, role, msb/lsb/width, where that position came from, and "
		"the canonical sources behind it. CALL IT WITH NO ARGUMENTS FIRST to list every "
		"approved structure and its identifiers. definition_id must be an identifier "
		"that listing returned (it starts with 'bfd-'); source_candidate_id must be one "
		"it returned starting with 'bit-'. Passing a field name, a section number, a "
		"'std-' source id or any guessed label is an error and will keep failing -- list "
		"first, then ask by identifier. Only reviewed structures are returned, never a "
		"candidate. A result may be STRUCTURALLY_INCOMPLETE, meaning the diagram names "
		"something it never positions: report that, and do not infer the missing field. "
		"Fields carry both declared_* (what the source states) and msb/lsb (physical "
		"position); value_groups are segments of ONE value, packing_groups are "
		"INDEPENDENT values sharing one container.",
		spv_dict_of("type", spv_str("object"), "properties", properties, NULL),
		tool_result_policy_new(8000, true, 4000));

	if (!spec)
		return NULL;

	sp_vec_push(specs, spec);
	properties = with_binding_properties(spv_dict_of("source_id", string, NULL));
	spec = standard_spec(
		"standard.cite",
		"Citation metadata ONLY, for a source ID whose citation you do not already have "
		"-- one found in a cross-reference, say. It returns no text and is NOT a reading "
		"of the standard: nothing it returns can support a statement about what the "
		"standard requires. Every unit standard.fetch returns already carries its "
		"citation, so calling this for one of those buys nothing and costs a round trip.",
		spv_dict_of("type", spv_str("object"), "properties", properties,
			    "required", spv_list_of(1, spv_str("source_id")), NULL),
		NULL);

	if (!spec)
		return NULL;

	sp_vec_push(specs, spec);

	return specs;
}

/**
 * @brief Gives the active binding first, then the companions bound beside it.
 *
 * @param context  Execution context; its metadata carries the binding.
 * @return Vector of struct standard_binding *; NULL with a pending error.
 * @exception PermissionError when no standard is bound.
 * @exception StandardSchemaError when a binding is malformed.
 */

static struct sp_vec *bindings_of(struct tool_execution_context *context)
{
	sp_val *raw = spv_get(context->metadata, "standard_binding");
	sp_val *companions;
	struct standard_binding *binding;
	struct sp_vec *bindings;

	if (!spv_is_dict(raw))
		return static_cast<struct sp_vec*>(sp_raise(&PermissionError, "no standard is bound to this task"));

	binding = standard_binding_from_val(raw);

	if (!binding)
		return NULL;

	bindings = sp_vec_new();
	sp_vec_push(bindings, binding);
	companions = spv_get(raw, "companions");

	for (size_t i = 0; spv_is_list(companions) && i < spv_len(companions); i++) {
		sp_val *companion = spv_at(companions, (int64_t)i);

		if (!spv_is_dict(companion))
			continue;

		binding = standard_binding_from_val(companion);

		if (!binding)
			return NULL;

		sp_vec_push(bindings, binding);
	}

	return bindings;
}

/**
 * @brief Gives the bound standard the arguments name, or the active one.
 *
 * A revision alone names the bound standard that carries it, when exactly
 * one does.
 *
 * @param context    Execution context.
 * @param arguments  Dict that may hold "standard_id" and "revision".
 * @return The binding; NULL with a pending error.
 * @exception PermissionError when the arguments name a standard that is not
 *            bound or a revision that is not its bound one.
 */

static struct standard_binding *binding_named(struct tool_execution_context *context,
					      const sp_val *arguments)
{
	struct sp_vec *bindings = bindings_of(context);
	sp_val *wanted, *revision;
	struct standard_binding *binding;

	if (!bindings)
		return NULL;

	wanted = spv_get(arguments, "standard_id");
	revision = spv_get(arguments, "revision");
	binding = static_cast<struct standard_binding*>(bindings->items[0]);

	if (wanted) {
		struct standard_binding *named = NULL;
		struct sp_strv *ids = sp_strv_new();

		for (size_t i = 0; i < bindings->len; i++) {
			struct standard_binding *item = static_cast<struct standard_binding*>(bindings->items[i]);

			sp_strv_push(ids, item->standard_id);

			if (!named && spv_is_str(wanted) &&
			    sp_streq(item->standard_id, spv_as_str(wanted)))
				named = item;
		}

		if (!named)
			return static_cast<struct standard_binding*>(sp_raise(&PermissionError,
					"requested standard %s is not an active StandardBinding; "
					"the bound standards are %s -- omit standard_id and "
					"revision to use them all",
					text_of(wanted), sp_join(", ", ids)));

		binding = named;
	}

	if (!wanted && revision) {
		struct standard_binding *carrying = NULL;
		size_t count = 0;

		for (size_t i = 0; i < bindings->len; i++) {
			struct standard_binding *item = static_cast<struct standard_binding*>(bindings->items[i]);

			if (spv_is_str(revision) &&
			    sp_streq(item->revision, spv_as_str(revision))) {
				carrying = item;
				count++;
			}
		}

		if (count == 1)
			binding = carrying;
	}

	if (revision && !(spv_is_str(revision) &&
			  sp_streq(spv_as_str(revision), binding->revision)))
		return static_cast<struct standard_binding*>(sp_raise(&PermissionError,
				"requested revision does not equal the active StandardBinding of "
				"%s; the bound revisions are supplied by the task -- omit "
				"standard_id and revision instead of restating them",
				binding->standard_id));

	return binding;
}

/**
 * @brief Merges the results of several standards, alternating by rank.
 *
 * Scores from different corpora are not on one scale, so no standard's
 * first hit may be buried under another's tenth.
 *
 * @param rankings  Vector of vectors of results.
 * @param limit     Results kept at most.
 * @return The merged results.
 */

static struct sp_vec *interleave(const struct sp_vec *rankings, int64_t limit)
{
	struct sp_vec *merged = sp_vec_new();
	size_t longest = 0;

	for (size_t i = 0; i < rankings->len; i++) {
		struct sp_vec *items = static_cast<struct sp_vec*>(rankings->items[i]);

		if (items->len > longest)
			longest = items->len;
	}

	for (size_t position = 0; position < longest; position++) {
		for (size_t i = 0; i < rankings->len; i++) {
			struct sp_vec *items = static_cast<struct sp_vec*>(rankings->items[i]);

			if (position < items->len)
				sp_vec_push(merged, items->items[position]);
		}
	}

	return sp_vec_slice(merged, 0, limit);
}

/**
 * @brief Creates the service of one store.
 *
 * @param store     Store the bindings name.
 * @param embedder  Query embedder for vector retrieval; NULL takes the
 *                  locally configured one, and none at all when that cannot
 *                  be built.
 * @return The service.
 */

struct standard_tool_service *standard_tool_service_new(struct standard_store *store,
							struct local_standard_embedder *embedder)
{
	struct standard_tool_service *self = SP_NEW(struct standard_tool_service);

	self->store = store;

	if (!embedder) {
		embedder = standard_vector_index_configured_local_embedder();

		if (sp_err_is(&RuntimeError) || sp_err_is(&ValueError)) {
			sp_err_clear();
			embedder = NULL;
		}
	}

	self->retrieval = standard_retrieval_new(store, embedder, NULL);
	self->structures = standard_structure_access_new(store);

	return self;
}

/**
 * @brief Gives the bound standard after checking it against the store.
 *
 * @param self       The service.
 * @param context    Execution context.
 * @param arguments  Dict that may name the standard and the revision.
 * @return The binding; NULL with a pending error.
 * @exception PermissionError when the canonical source or the retrieval
 *            changed since binding.
 */

static struct standard_binding *active_binding(struct standard_tool_service *self,
					       struct tool_execution_context *context,
					       const sp_val *arguments)
{
	struct standard_binding *binding = binding_named(context, arguments);
	struct standard_binding *current;

	if (!binding)
		return NULL;

	current = standard_store_binding(self->store, binding->standard_id, binding->revision,
					 binding->bound_at);

	if (!current)
		return NULL;

	if (!sp_streq(binding->pdf_sha256, current->pdf_sha256) ||
	    !sp_streq(binding->corpus_manifest_sha256, current->corpus_manifest_sha256))
		return static_cast<struct standard_binding*>(sp_raise(&PermissionError,
				"active StandardBinding canonical source changed"));

	if (!sp_streq(retrieval_identity(binding), retrieval_identity(current)))
		return static_cast<struct standard_binding*>(sp_raise(&PermissionError, "active StandardBinding retrieval changed; "
				"fresh binding/retrieval required"));

	return binding;
}

/**
 * @brief Gives the bound standard holding a source, unless the arguments name one.
 *
 * Source ids are content hashes, so at most one bound standard holds a given
 * id; the active standard is asked first.
 *
 * @param self       The service.
 * @param context    Execution context.
 * @param arguments  The call's arguments.
 * @param source_id  The source asked for.
 * @return The binding; NULL with a pending error.
 */

static struct standard_binding *owner_of(struct standard_tool_service *self,
					 struct tool_execution_context *context,
					 const sp_val *arguments, const char *source_id)
{
	struct sp_vec *bindings;

	if (spv_get(arguments, "standard_id"))
		return active_binding(self, context, arguments);

	bindings = bindings_of(context);

	if (!bindings)
		return NULL;

	if (bindings->len == 1)
		return active_binding(self, context, arguments);

	for (size_t i = 0; i < bindings->len; i++) {
		struct standard_binding *binding = static_cast<struct standard_binding*>(bindings->items[i]);

		if (!standard_retrieval_cite(self->retrieval, binding->standard_id,
					     binding->revision, source_id)) {
			if (sp_err_is(&KeyError)) {
				sp_err_clear();
				continue;
			}

			return NULL;
		}

		return active_binding(self, context,
				      spv_dict_of("standard_id", spv_str(binding->standard_id),
						  NULL));
	}

	return active_binding(self, context, spv_dict());
}

/**
 * @brief Decides the retrieval mode one bound standard is searched in.
 *
 * @param self     The service.
 * @param binding  The bound standard.
 * @return The mode; NULL with a pending error.
 * @exception StandardConfigurationError when the document's settings cannot
 *            be read or the variable names no mode.
 */

static const char *search_mode(struct standard_tool_service *self,
			       const struct standard_binding *binding)
{
	sp_val *settings = standard_store_load_retrieval_settings(
		self->retrieval->store, binding->standard_id, binding->revision);
	sp_val *declared;

	if (!settings) {
		if (sp_err_is(&StandardStoreError)) {
			const char *message = sp_err_msg();

			sp_err_clear();

			return static_cast<const char*>(sp_raise(&StandardConfigurationError, "%s", message));
		}

		return NULL;
	}

	declared = spv_get(settings, "mode");

	return standard_tools_configured_mode(spv_truthy(declared) ? text_of(declared) : NULL);
}

/**
 * @brief Gives the binding as a result reports it.
 *
 * @param binding  The binding.
 * @return Dict of the identities a result names.
 */

static sp_val *binding_report(const struct standard_binding *binding)
{
	return spv_dict_of("standard_id", spv_str(binding->standard_id),
			   "revision", spv_str(binding->revision),
			   "corpus_manifest_sha256", spv_str(binding->corpus_manifest_sha256),
			   "index_fingerprint", spv_str(binding->index_fingerprint),
			   "retrieval_fingerprint",
			   spv_str(or_str(binding->retrieval_fingerprint,
					  binding->index_fingerprint)), NULL);
}

/**
 * @brief Handles `standard.search`.
 *
 * Searches the standard the arguments name, or every bound standard with
 * their results alternating by rank. The answer is kept in the turn's cache
 * under the query and the retrieval fingerprints, and served from it.
 *
 * @param self       The service.
 * @param context    Execution context; its metadata carries the binding.
 * @param arguments  Dict with "query" and the optional "section", "limit",
 *                   "standard_id" and "revision".
 * @return The result, whose text is the JSON answer; NULL with a pending
 *         error on failure.
 * @exception StandardToolRefusal for an empty query, a limit that is not a
 *            whole number, or a query the retrieval rejects.
 * @exception PermissionError when no standard is bound, the arguments name
 *            one that is not, or a binding no longer matches the store.
 * @exception StandardConfigurationError when the retrieval mode cannot be
 *            decided.
 */

struct tool_handler_result *standard_tool_service_search(struct standard_tool_service *self,
							 struct tool_execution_context *context,
							 const sp_val *arguments)
{
	struct sp_vec *searched = sp_vec_new(), *responses, *rankings, *results;
	struct standard_binding *binding;
	struct standard_search_response *response;
	struct tool_handler_result *result;
	struct sp_strv *modes = sp_strv_new();
	sp_val *raw_query, *section, *limit_value, *key, *payload, *list, *ids, *expanded;
	const char *query, *retrieval_fingerprint, *key_text;
	int64_t limit = 5, lexical = 0, vector = 0;
	char *text;

	if (spv_get(arguments, "standard_id") || spv_get(arguments, "revision")) {
		binding = active_binding(self, context, arguments);

		if (!binding)
			return NULL;

		sp_vec_push(searched, binding);
	} else {
		struct sp_vec *bindings = bindings_of(context);

		if (!bindings)
			return NULL;

		for (size_t i = 0; i < bindings->len; i++) {
			struct standard_binding *item = static_cast<struct standard_binding*>(bindings->items[i]);

			binding = active_binding(self, context,
						 spv_dict_of("standard_id",
							     spv_str(item->standard_id), NULL));

			if (!binding)
				return NULL;

			sp_vec_push(searched, binding);
		}
	}

	binding = static_cast<struct standard_binding*>(searched->items[0]);
	raw_query = spv_get(arguments, "query");
	query = spv_truthy(raw_query) ? text_of(raw_query) : "";
	section = spv_get(arguments, "section");

	if (!*sp_strip(query))
		return static_cast<struct tool_handler_result*>(standard_tool_refusal_raise(
			STANDARD_TOOLS_INVALID_QUERY, "query must be non-empty text",
			spv_dict_of("how", spv_str("call standard.search again with the wording "
						   "to look for; a query that matches nothing "
						   "comes back as a result with result_count 0, "
						   "not as this refusal"), NULL)));

	limit_value = spv_get(arguments, "limit");

	if (spv_has(arguments, "limit") && int_of(limit_value, &limit) < 0) {
		if (!sp_err_is(&TypeError) && !sp_err_is(&ValueError))
			return NULL;

		sp_err_clear();

		return static_cast<struct tool_handler_result*>(standard_tool_refusal_raise(
			STANDARD_TOOLS_INVALID_QUERY, "limit must be a whole number",
			spv_dict_of("how", spv_str("omit limit to take the default, or pass an "
						   "integer"), NULL)));
	}

	retrieval_fingerprint = retrieval_identity(binding);

	for (size_t i = 0; i < searched->len; i++) {
		const char *mode = search_mode(self, static_cast<const struct standard_binding*>(searched->items[i]));

		if (!mode)
			return NULL;

		sp_strv_push(modes, mode);
	}

	/* The turn's cache is keyed by text: the call and its retrieval identities. */

	list = spv_list();

	for (size_t i = 0; i < searched->len; i++)
		spv_append(list, spv_list_of(2, spv_str(retrieval_identity(static_cast<const struct standard_binding*>(searched->items[i]))),
					     spv_str(modes->items[i])));

	key = spv_list_of(5, spv_str("standard.search"), list, spv_str(query),
			  spv_copy(section), spv_int(limit));
	key_text = sp_json_dumps_ex(key, SP_JSON_UNICODE | SP_JSON_DEFAULT_STR, -1);

	if (!key_text)
		return NULL;

	if (context->cache && spv_has(context->cache, key_text))
		return static_cast<struct tool_handler_result*>(spv_as_ptr(spv_get(context->cache, key_text)));

	responses = sp_vec_new();
	rankings = sp_vec_new();

	for (size_t i = 0; i < searched->len; i++) {
		struct standard_binding *item = static_cast<struct standard_binding*>(searched->items[i]);
		struct standard_retrieval_search_opts opts = {
			.section = section ? text_of(section) : NULL,
			.limit = spv_int(limit),
			.mode = modes->items[i],
		};

		response = standard_retrieval_search_response(self->retrieval, item->standard_id,
							      item->revision, query, &opts);

		if (!response) {
			const char *message;

			if (!sp_err_is(&ValueError))
				return NULL;

			message = sp_err_msg();
			sp_err_clear();

			return static_cast<struct tool_handler_result*>(standard_tool_refusal_raise(
				STANDARD_TOOLS_INVALID_QUERY, message,
				spv_dict_of("how", spv_str("reword the query, or omit limit to "
							   "take the default"), NULL)));
		}

		sp_vec_push(responses, response);
		sp_vec_push(rankings, response->results);
	}

	response = static_cast<struct standard_search_response*>(responses->items[0]);
	results = interleave(rankings, limit);
	list = spv_list();
	ids = spv_list();
	expanded = spv_list();

	for (size_t i = 0; i < results->len; i++) {
		struct standard_search_result *item = static_cast<struct standard_search_result*>(results->items[i]);

		spv_append(list, standard_search_result_to_val(item));
		spv_append(ids, spv_str(item->source_id));
	}

	for (size_t i = 0; i < responses->len; i++) {
		struct standard_search_response *item = static_cast<struct standard_search_response*>(responses->items[i]);

		lexical += item->lexical_candidate_count;
		vector += item->vector_candidate_count;

		for (size_t j = 0; item->expanded_cross_reference_ids &&
				   j < item->expanded_cross_reference_ids->len; j++)
			spv_append(expanded, spv_str(item->expanded_cross_reference_ids->items[j]));
	}

	payload = spv_dict_of(
		"binding", binding_report(binding),
		"result_count", spv_int((int64_t)results->len),
		"retrieval_mode_used", spv_str(response->retrieval_mode_used),
		"retrieval_capability", spv_str(response->retrieval_capability),
		"evidence_completion", spv_str(response->evidence_completion),
		"completion_budget", spv_int(response->completion_budget),
		"results", list, NULL);

	if (searched->len > 1) {
		sp_val *names = spv_list();

		for (size_t i = 0; i < searched->len; i++) {
			struct standard_binding *item = static_cast<struct standard_binding*>(searched->items[i]);

			spv_append(names, spv_str(sp_fmt("%s %s", item->standard_id,
							 item->revision)));
		}

		spv_set(payload, "standards_searched", names);
	}

	text = dump(payload);

	if (!text)
		return NULL;

	result = tool_handler_result_new(text);
	result->metadata = spv_dict_of(
		"standard_event", spv_str("standard_search_completed"),
		"standard_binding", spv_get(payload, "binding"),
		"query_sha256", spv_str(sp_sha256_hex(query)),
		"result_count", spv_int((int64_t)results->len),
		"standard_source_ids", ids,
		"retrieval_mode_used", spv_str(response->retrieval_mode_used),
		"retrieval_capability", spv_str(response->retrieval_capability),
		"evidence_completion", spv_str(response->evidence_completion),
		"completion_budget", spv_int(response->completion_budget),
		"retrieval_fingerprint", spv_str(retrieval_fingerprint),
		"lexical_candidate_count", spv_int(lexical),
		"vector_candidate_count", spv_int(vector),
		"expanded_cross_reference_ids", expanded, NULL);

	if (context->cache)
		spv_set(context->cache, key_text, spv_ptr(result, "tool_handler_result"));

	return result;
}

/**
 * @brief Handles `standard.fetch`.
 *
 * Reads one canonical source unit with its parent and neighbours; a table
 * caption also gets the row units beside it. The result's text is the whole
 * structured answer, its model text the bounded rendering.
 *
 * @param self       The service.
 * @param context    Execution context; its metadata carries the binding.
 * @param arguments  Dict with "source_id" and the optional "include_parent",
 *                   "text_offset", "standard_id" and "revision".
 * @return The result; NULL with a pending error on failure.
 * @exception StandardToolRefusal for a malformed source id or text offset,
 *            one this turn did not retrieve, or one this revision does not
 *            hold.
 * @exception PermissionError when no standard is bound or a binding no
 *            longer matches the store.
 */

struct tool_handler_result *standard_tool_service_fetch(struct standard_tool_service *self,
							struct tool_execution_context *context,
							const sp_val *arguments)
{
	const char *source_id = source_id_of(arguments);
	struct standard_binding *binding;
	struct tool_handler_result *result;
	sp_val *fetched, *metadata_binding;
	bool include_parent = true;
	int64_t offset = 0;
	char *text, *model_text;

	if (!source_id)
		return NULL;

	binding = owner_of(self, context, arguments, source_id);

	if (!binding || require_owned(context, source_id) < 0)
		return NULL;

	if (spv_has(arguments, "text_offset") &&
	    int_of(spv_get(arguments, "text_offset"), &offset) < 0) {
		if (!sp_err_is(&TypeError) && !sp_err_is(&ValueError))
			return NULL;

		sp_err_clear();

		return static_cast<struct tool_handler_result*>(standard_tool_refusal_raise(
			STANDARD_TOOLS_INVALID_SOURCE_ID,
			"text_offset must be a non-negative integer",
			spv_dict_of("how", spv_str("call again without text_offset, or with the "
						   "value the previous result named"), NULL)));
	}

	if (offset < 0)
		offset = 0;

	if (spv_has(arguments, "include_parent"))
		include_parent = spv_truthy(spv_get(arguments, "include_parent"));

	fetched = standard_retrieval_fetch(self->retrieval, binding->standard_id,
					   binding->revision, source_id, include_parent, 1);

	if (!fetched) {
		if (!sp_err_is(&KeyError))
			return NULL;

		/* Well formed and absent: a real answer about this revision. */

		sp_err_clear();

		return static_cast<struct tool_handler_result*>(standard_tool_refusal_raise(
			STANDARD_TOOLS_SOURCE_NOT_FOUND,
			"no canonical source unit has that id in this revision", source_recovery()));
	}

	/*
	 * A table arrives as a caption unit and a run of unlabelled row units;
	 * the relationship is derived here, read-only, from what the fetch
	 * already returned.
	 */

	fetched = attach_table_rows(fetched);
	text = dump(fetched);

	if (!text)
		return NULL;

	/*
	 * The structured form is what is kept, traced and stored; the
	 * rendering, bounded by the tool's own budget, is what the model sees.
	 */

	model_text = standard_tools_render_fetch_for_model(
		fetched, fetch_policy()->model_context_chars, offset);
	metadata_binding = spv_dict_of(
		"standard_id", spv_str(binding->standard_id),
		"revision", spv_str(binding->revision),
		"corpus_manifest_sha256", spv_str(binding->corpus_manifest_sha256),
		"index_fingerprint", spv_str(binding->index_fingerprint),
		"retrieval_fingerprint", spv_str(retrieval_identity(binding)), NULL);
	result = tool_handler_result_new(text);
	result->model_text = model_text;
	result->metadata = spv_dict_of(
		"standard_event", spv_str("standard_source_fetched"),
		"standard_binding", metadata_binding,
		"standard_source_ids", spv_list_of(1, spv_str(source_id)),
		"source_id", spv_str(source_id),
		"citation", spv_get(fetched, "citation"),
		"text_offset", spv_int(offset), NULL);

	return result;
}

/**
 * @brief Handles `standard.cite`.
 *
 * Gives citation metadata only, and only for a handle this turn retrieved:
 * the section and the page are what it takes to cite a clause never read.
 *
 * @param self       The service.
 * @param context    Execution context; its metadata carries the binding.
 * @param arguments  Dict with "source_id" and the optional "standard_id"
 *                   and "revision".
 * @return The result; NULL with a pending error on failure.
 * @exception StandardToolRefusal for a malformed source id, one this turn
 *            did not retrieve, or one this revision does not hold.
 * @exception PermissionError when no standard is bound or a binding no
 *            longer matches the store.
 */

struct tool_handler_result *standard_tool_service_cite(struct standard_tool_service *self,
						       struct tool_execution_context *context,
						       const sp_val *arguments)
{
	const char *source_id = source_id_of(arguments);
	struct standard_binding *binding;
	struct standard_citation *citation;
	struct tool_handler_result *result;
	char *text;

	if (!source_id)
		return NULL;

	binding = owner_of(self, context, arguments, source_id);

	if (!binding)
		return NULL;

	/*
	 * A citation dereferences a handle too: the section and the page are
	 * exactly what it takes to cite a clause this turn never read.
	 */

	if (require_owned(context, source_id) < 0)
		return NULL;

	citation = standard_retrieval_cite(self->retrieval, binding->standard_id,
					   binding->revision, source_id);

	if (!citation) {
		if (!sp_err_is(&KeyError))
			return NULL;

		sp_err_clear();

		return static_cast<struct tool_handler_result*>(standard_tool_refusal_raise(
			STANDARD_TOOLS_SOURCE_NOT_FOUND,
			"no canonical source unit has that id in this revision", source_recovery()));
	}

	text = dump(standard_citation_to_val(citation));

	if (!text)
		return NULL;

	result = tool_handler_result_new(text);
	result->metadata = spv_dict_of(
		"standard_source_ids", spv_list_of(1, spv_str(citation->source_id)),
		"citation", standard_citation_to_val(citation), NULL);

	return result;
}

/**
 * @brief Handles `standard.get_structure`.
 *
 * Without identifiers, lists every approved structure; with one, hands back
 * that reviewed structure. A structure that cannot be given comes back as a
 * result carrying the named reason, not as an error.
 *
 * @param self       The service.
 * @param context    Execution context; its metadata carries the binding.
 * @param arguments  Dict with the optional "definition_id",
 *                   "source_candidate_id", "require_structurally_complete",
 *                   "standard_id" and "revision".
 * @return The result; NULL with a pending error on failure.
 * @exception PermissionError when no standard is bound or a binding no
 *            longer matches the store.
 */

struct tool_handler_result *
standard_tool_service_get_structure(struct standard_tool_service *self,
				    struct tool_execution_context *context,
				    const sp_val *arguments)
{
	struct standard_binding *binding = active_binding(self, context, arguments);
	struct tool_handler_result *result;
	sp_val *definition_id, *candidate_id, *payload, *sources;
	const char *event;
	char *text;

	if (!binding)
		return NULL;

	definition_id = spv_get(arguments, "definition_id");
	candidate_id = spv_get(arguments, "source_candidate_id");

	if (!definition_id && !candidate_id) {
		payload = standard_structure_access_index(self->structures, binding->standard_id,
							  binding->revision);
		event = "standard_structure_listed";
		sources = spv_list();
	} else {
		struct standard_structure_access_get_opts opts = {
			.definition_id = spv_truthy(definition_id) ? text_of(definition_id) : NULL,
			.source_candidate_id = spv_truthy(candidate_id) ? text_of(candidate_id)
								       : NULL,
			.require_structurally_complete =
				spv_truthy(spv_get(arguments, "require_structurally_complete")),
		};

		payload = standard_structure_access_get(self->structures, binding->standard_id,
							binding->revision, &opts);
		event = "standard_structure_fetched";
		sources = payload ? spv_copy(spv_get(payload, "citation_source_ids")) : NULL;
	}

	if (!payload) {
		sp_val *refusal;

		if (!sp_err_is(&StructureAccessError))
			return NULL;

		/*
		 * A refusal is an answer the model must be able to act on, so it
		 * comes back as data with its reason.
		 */

		refusal = sp_err_payload();
		sp_err_clear();
		text = dump(structure_access_error_to_val(refusal));

		if (!text)
			return NULL;

		result = tool_handler_result_new(text);
		result->metadata = spv_dict_of(
			"standard_event", spv_str("standard_structure_refused"),
			"structure_refusal", spv_copy(spv_get(refusal, "reason")),
			"standard_refusal", spv_copy(spv_get(refusal, "reason")), NULL);

		return result;
	}

	text = dump(payload);

	if (!text)
		return NULL;

	result = tool_handler_result_new(text);
	result->metadata = spv_dict_of(
		"standard_event", spv_str(event),
		"standard_binding", spv_dict_of(
			"standard_id", spv_str(binding->standard_id),
			"revision", spv_str(binding->revision),
			"corpus_manifest_sha256", spv_str(binding->corpus_manifest_sha256), NULL),
		"standard_source_ids", sources ? sources : spv_list(),
		"definition_id", spv_get(payload, "definition_id"),
		"structural_completeness", spv_get(payload, "structural_completeness"), NULL);

	return result;
}

/** One registered tool: the service and the handler it answers through. */

struct answering {
	struct standard_tool_service *service;
	struct tool_handler_result *(*handler)(struct standard_tool_service *self,
					       struct tool_execution_context *context,
					       const sp_val *arguments);
};

/**
 * @brief Runs one standard tool; refusals come back as data.
 *
 * Every standard result passes through here, so every handle the model is
 * shown is recorded here as issued during this turn, and nothing else has
 * to remember to do it.
 *
 * @param ctx        The struct answering of the tool.
 * @param context    Execution context of the call.
 * @param arguments  The call's arguments.
 * @return The result; NULL with a pending error other than a refusal.
 */

static struct tool_handler_result *answer(void *ctx, struct tool_execution_context *context,
					  const sp_val *arguments)
{
	struct answering *answering = static_cast<struct answering*>(ctx);
	struct tool_handler_result *result;

	result = answering->handler(answering->service, context, arguments);

	if (!result) {
		sp_val *payload;

		if (!sp_err_is(&StandardToolRefusal))
			return NULL;

		payload = sp_err_payload();
		sp_err_clear();

		return refused(payload);
	}

	if (context->cache && result->text)
		evidence_handles_issue(context->cache, result->text);

	return result;
}

/**
 * @brief Registers the four tools with their handlers.
 *
 * Each handler is wrapped so that a StandardToolRefusal comes back as a
 * result, and so that every source id a result shows is recorded as issued
 * during this turn.
 *
 * @param self      The service.
 * @param registry  Registry to add the tools to.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when one of the tools is already registered.
 */

int standard_tool_service_register(struct standard_tool_service *self,
				   struct tool_registry *registry)
{
	struct sp_vec *specs = standard_tools_standard_tool_specs();

	if (!specs)
		return -1;

	for (size_t i = 0; i < specs->len; i++) {
		struct tool_spec *spec = static_cast<struct tool_spec*>(specs->items[i]);
		struct answering *answering = SP_NEW(struct answering);

		answering->service = self;

		if (sp_streq(spec->name, "standard.search"))
			answering->handler = standard_tool_service_search;
		else if (sp_streq(spec->name, "standard.fetch"))
			answering->handler = standard_tool_service_fetch;
		else if (sp_streq(spec->name, "standard.cite"))
			answering->handler = standard_tool_service_cite;
		else
			answering->handler = standard_tool_service_get_structure;

		if (tool_registry_register(registry, spec, answer, answering) < 0)
			return -1;
	}

	return 0;
}
