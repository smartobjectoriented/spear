/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Labelled benchmark for the skill gate: which skills a turn is offered.
 *
 * Eligibility is the deterministic selector's and is never questioned here;
 * the policies differ only in how they choose among the eligible skills.
 */

#include <math.h>

#include <client/context/context_selection.h>
#include <client/context/context_sources.h>
#include <client/context/skill_library.h>
#include <client/context/workspace_context.h>
#include <client/eval/skill_gate/skill_gate_bench.h>
#include <client/retrieval/vector_store.h>
#include <common/sp_args.h>
#include <common/sp_fs.h>
#include <common/sp_re.h>
#include <common/sp_time.h>

/**
 * @brief One cached vector.
 */

struct cached_vector {
	float *data; /**< The components. */
	size_t dim;  /**< Their number. */
};

/**
 * @brief Gives the directory of this bench in the application tree.
 *
 * Its `fixture` directory and `cases.json` are the default skills and cases.
 *
 * @return The directory, two levels below the application directory.
 */

const char *skill_gate_bench_here(void)
{
	static const char *here;

	if (!here)
		here = sp_app_file("eval/skill_gate");

	return here;
}

/**
 * @brief Builds the workspace a case runs in.
 *
 * A name found in `projects` is a registered project rooted at its "path".
 * Otherwise the case file's own entry decides whether it is registered, and
 * the root is a directory that does not exist.
 *
 * @param name        Workspace name of the case.
 * @param workspaces  The case file's "workspaces" dict: name -> {"registered",
 *                    "spec"}; may be empty.
 * @param projects    Dict of real projects, name -> registry entry; may be empty.
 * @return The workspace; NULL with a pending error on failure.
 * @exception KeyError when a project entry has no "path".
 */

struct workspace_context *skill_gate_bench_workspace_for(const char *name,
							 const sp_val *workspaces,
							 const sp_val *projects)
{
	sp_val *entry;
	const char *root;
	bool registered;

	if (spv_has(projects, name)) {
		sp_val *spec = spv_get(projects, name);
		const char *path;

		if (!spv_has(spec, "path"))
			return static_cast<struct workspace_context*>(sp_raise(&KeyError, "'path'"));

		path = spv_to_str(spv_get(spec, "path"));

		return workspace_context_from_session(name, spec, true, path, path, NULL, NULL);
	}

	entry = spv_get(workspaces, name);
	registered = spv_truthy(spv_get(entry, "registered"));
	root = sp_fmt("/nonexistent/%s", name);

	return workspace_context_from_session(registered ? name : "", spv_get(entry, "spec"),
					      registered, root, root, NULL, NULL);
}

/**
 * @brief Opens the embedder with an empty cache.
 *
 * @return The embedder; NULL with a pending error when it cannot be set up.
 */

struct mini_lm *mini_lm_new(void)
{
	struct mini_lm *self = SP_NEW(struct mini_lm);

	self->function = (void *)vector_store_default_embedding_function;
	self->cache = sp_map_new();

	return self;
}

/**
 * @brief Embeds a text, once.
 *
 * @param self  The embedder.
 * @param text  Text to embed.
 * @param dim   Receives the number of components.
 * @return The vector, shared with the cache; NULL with a pending error when
 *         the embedding fails.
 */

const float *mini_lm_vector(struct mini_lm *self, const char *text, size_t *dim)
{
	struct cached_vector *cached = static_cast<struct cached_vector*>(sp_map_get(self->cache, text));

	if (!cached) {
		vector_store_embed_fn embed = (vector_store_embed_fn)self->function;
		size_t n = 0;
		float *data = embed(NULL, sp_strv_of(text, NULL), &n);

		if (!data)
			return NULL;

		cached = SP_NEW(struct cached_vector);
		cached->data = data;
		cached->dim = n;
		sp_map_set(self->cache, text, cached);
	}

	*dim = cached->dim;

	return cached->data;
}

/**
 * @brief Measures the cosine distance between two texts.
 *
 * @param self   The embedder.
 * @param left   First text.
 * @param right  Second text.
 * @return One minus the cosine of their vectors. 0 with a pending error on
 *         failure: test sp_err().
 * @exception ZeroDivisionError when one of the vectors is null.
 */

double mini_lm_distance(struct mini_lm *self, const char *left, const char *right)
{
	double dot = 0, na = 0, nb = 0, norm;
	const float *a, *b;
	size_t da, db, i;

	a = mini_lm_vector(self, left, &da);

	if (!a)
		return 0;

	b = mini_lm_vector(self, right, &db);

	if (!b)
		return 0;

	for (i = 0; i < da && i < db; i++)
		dot += (double)a[i] * (double)b[i];

	for (i = 0; i < da; i++)
		na += (double)a[i] * (double)a[i];

	for (i = 0; i < db; i++)
		nb += (double)b[i] * (double)b[i];

	norm = sqrt(na) * sqrt(nb);

	if (norm == 0) {
		sp_raise(&ZeroDivisionError, "float division by zero");

		return 0;
	}

	return 1.0 - dot / norm;
}

/**
 * @brief Reads a skill's declared `triggers:`.
 *
 * The skill library keeps it as an unknown frontmatter key: a comma-separated
 * list, optionally in square brackets, each item optionally quoted.
 *
 * @param skill  The skill.
 * @return The trigger terms, in order; empty when the skill declares none.
 */

struct sp_strv *skill_gate_bench_triggers(const struct skill *skill)
{
	const char *value = static_cast<const char*>(skill->extra ? sp_map_get(skill->extra, "triggers") : NULL);
	struct sp_strv *found = sp_strv_new(), *items;
	size_t i;

	items = sp_split(sp_strip_chars(value ? value : "", "[]"), ",");

	for (i = 0; i < items->len; i++) {
		char *item = sp_strip(items->items[i]);

		if (!sp_empty(item))
			sp_strv_push(found, sp_strip_chars(item, "'\""));
	}

	return found;
}

/**
 * @brief Tells whether a request uses one of a skill's declared triggers.
 *
 * Case is ignored, and a trigger matches only as a whole term: not inside a
 * longer word, nor next to a hyphen.
 *
 * @param skill    The skill.
 * @param request  The user's request.
 * @return true when at least one trigger occurs.
 */

bool skill_gate_bench_triggered(const struct skill *skill, const char *request)
{
	struct sp_strv *terms = skill_gate_bench_triggers(skill);
	char *words = sp_lower(request);
	size_t i;

	for (i = 0; i < terms->len; i++) {
		char *pattern = sp_fmt("(?<![\\w-])%s(?![\\w-])", sp_re_escape(sp_lower(terms->items[i])));

		if (sp_re_search_p(pattern, 0, words))
			return true;
	}

	return false;
}

/**
 * @brief Gives the identifier a skill is selected under.
 *
 * @param skill  The skill.
 * @return "skill:<name>".
 */

static char *skill_id(const struct skill *skill)
{
	return sp_fmt("skill:%s", skill->name);
}

/**
 * @brief Indexes a library by skill identifier.
 *
 * @param library  The skills (struct skill *).
 * @return Map, "skill:<name>" -> struct skill *, in library order.
 */

static struct sp_map *by_id(const struct sp_vec *library)
{
	struct sp_map *map = sp_map_new();
	size_t i;

	for (i = 0; i < library->len; i++)
		sp_map_set(map, skill_id(static_cast<const struct skill*>(library->items[i])), library->items[i]);

	return map;
}

/**
 * @brief Orders skill identifiers by their distance from the request.
 *
 * @param a    First identifier (an sp_val str).
 * @param b    Second identifier.
 * @param ctx  Dict, identifier -> distance.
 * @return Negative when a is nearer.
 */

static int compare_distance(const void *a, const void *b, void *ctx)
{
	double x = spv_get_float(static_cast<const sp_val*>(ctx), spv_as_str(static_cast<const sp_val*>(a)), 0), y = spv_get_float(static_cast<const sp_val*>(ctx), spv_as_str(static_cast<const sp_val*>(b)), 0);

	return (x > y) - (x < y);
}

/**
 * @brief Sorts a list of skill identifiers, nearest first.
 *
 * @param ids       List of str.
 * @param distance  Dict, identifier -> distance.
 * @return A new sorted list; the sort is stable.
 */

static sp_val *nearest_first(const sp_val *ids, const sp_val *distance)
{
	sp_val *sorted = spv_copy(ids);

	spv_sort(sorted, compare_distance, (void *)distance);

	return sorted;
}

/**
 * @brief Computes, for every case and phase, what every policy chooses from.
 *
 * @param spec      The case file: {"cases": [{"id", "workspace", "request",
 *                  "phases", "relevant", "irrelevant"}], "workspaces": {...}}.
 * @param library   The skills (struct skill *).
 * @param projects  As skill_gate_bench_workspace_for().
 * @param minilm    The embedder.
 * @return A list of row dicts: "case", "phase", "eligible" (ids
 *         "skill:<name>" the selector kept), "distance" (id -> distance from
 *         the request, for the whole library), "nearest" (every id, nearest
 *         first) and "ms"; NULL with a pending error on failure.
 * @exception KeyError when a case lacks one of its keys.
 */

sp_val *skill_gate_bench_evaluate(const sp_val *spec, const struct sp_vec *library,
				  const sp_val *projects, struct mini_lm *minilm)
{
	struct sp_map *index = by_id(library);
	struct sp_vec *entries = sp_vec_new(), *candidates;
	sp_val *rows = spv_list(), *workspaces = spv_get(spec, "workspaces"), *c, *phase;
	struct sp_strv *ids = sp_map_keys(index);
	size_t i;

	for (i = 0; i < library->len; i++) {
		const struct skill *skill = static_cast<const struct skill*>(library->items[i]);
		struct context_sources_skill_entry *entry = SP_NEW(struct context_sources_skill_entry);

		entry->name = skill->name;
		entry->text = skill_document(skill);
		entry->names = skill->scope_declared ? skill->scope : sp_strv_new();
		sp_vec_push(entries, entry);
	}

	candidates = context_sources_skill_candidates(entries);

	if (!workspaces)
		workspaces = spv_dict();

	SPV_LIST_FOREACH(spv_get(spec, "cases"), c) {
		struct workspace_context *workspace;
		const char *request = spv_get_str(c, "request");

		if (!spv_has(c, "workspace") || !spv_has(c, "phases") || !request)
			return static_cast<sp_val*>(sp_raise(&KeyError, "%s",
					!spv_has(c, "workspace") ? "'workspace'"
					: !spv_has(c, "phases")  ? "'phases'" : "'request'"));

		workspace = skill_gate_bench_workspace_for(spv_get_str(c, "workspace"), workspaces,
							   projects);

		if (!workspace)
			return NULL;

		SPV_LIST_FOREACH(spv_get(c, "phases"), phase) {
			struct context_selection *selection;
			sp_val *eligible = spv_list(), *distance = spv_dict();
			double started = sp_time_perf_counter();
			size_t j;

			selection = deterministic_context_selector_select(
				deterministic_context_selector_new(), workspace, spv_as_str(phase),
				candidates, request, NULL);

			if (!selection)
				return NULL;

			for (j = 0; j < selection->selected->len; j++)
				spv_append(eligible, spv_str(((struct candidate *)
							      selection->selected->items[j])->item_id));

			for (j = 0; j < ids->len; j++) {
				const struct skill *skill = static_cast<const struct skill*>(sp_map_get(index, ids->items[j]));
				double d = mini_lm_distance(minilm, request, skill_document(skill));

				if (sp_err())
					return NULL;

				spv_set_float(distance, ids->items[j], d);
			}

			spv_append(rows, spv_dict_of(
				"case", c, "phase", phase, "eligible", eligible, "distance", distance,
				"nearest", nearest_first(spv_from_strv(ids), distance), "ms",
				spv_float((sp_time_perf_counter() - started) * 1000), NULL));
		}
	}

	return rows;
}

/**
 * @brief Applies one policy to one row.
 *
 * @param row        A row of skill_gate_bench_evaluate().
 * @param policy     "all", "metadata", or anything else for the similarity
 *                   lookup ("current").
 * @param library    The skills (struct skill *).
 * @param threshold  Distance kept, a float; callers default to
 *                   SKILL_GATE_BENCH_DISTANCE. NULL only with "all".
 * @param cap        Skills kept at most, an int; callers default to
 *                   SKILL_GATE_BENCH_CAP. NULL for no cap.
 * @return The ids chosen, nearest first; NULL with a pending error on failure.
 * @exception TypeError when a policy that compares distances has no threshold.
 */

struct sp_strv *skill_gate_bench_choose(const sp_val *row, const char *policy,
					const struct sp_vec *library, const sp_val *threshold,
					const sp_val *cap)
{
	struct sp_map *index = by_id(library);
	const sp_val *distance = spv_get(row, "distance");
	const char *request = spv_get_str(spv_get(row, "case"), "request");
	sp_val *ranked = nearest_first(spv_get(row, "eligible"), distance), *item;
	struct sp_strv *chosen = sp_strv_new();

	if (sp_streq(policy, "all")) {
		chosen = spv_to_strv(ranked);
	} else if (sp_streq(policy, "metadata")) {
		SPV_LIST_FOREACH(ranked, item) {
			const char *id = spv_as_str(item);
			const struct skill *skill = static_cast<const struct skill*>(sp_map_get(index, id));
			bool declares = skill_gate_bench_triggers(skill)->len > 0;

			if (declares) {
				if (skill_gate_bench_triggered(skill, request))
					sp_strv_push(chosen, id);

				continue;
			}

			if (!spv_is_number(threshold))
				return static_cast<struct sp_strv*>(sp_raise(&TypeError, "'<=' not supported between instances of "
							    "'float' and 'NoneType'"));

			if (spv_get_float(distance, id, 0) <= spv_as_float(threshold, 0))
				sp_strv_push(chosen, id);
		}
	} else {
		struct sp_set *hits = sp_set_new();
		sp_val *nearest = spv_get(row, "nearest");
		size_t i;

		for (i = 0; i < spv_len(nearest) && i < SKILL_GATE_BENCH_LIBRARY_HITS; i++) {
			const char *id = spv_as_str(spv_at(nearest, (int64_t)i));

			if (!spv_is_number(threshold))
				return static_cast<struct sp_strv*>(sp_raise(&TypeError, "'<=' not supported between instances of "
							    "'float' and 'NoneType'"));

			if (spv_get_float(distance, id, 0) <= spv_as_float(threshold, 0))
				sp_set_add(hits, id);
		}

		SPV_LIST_FOREACH(ranked, item) {
			if (sp_set_has(hits, spv_as_str(item)))
				sp_strv_push(chosen, spv_as_str(item));
		}
	}

	if (!cap)
		return chosen;

	return sp_strv_slice(chosen, 0, spv_as_int(cap, 0));
}

/**
 * @brief Gives the members of a list of str that are also in a set.
 *
 * @param list  List of str.
 * @param keep  Members kept.
 * @return The set of the kept members.
 */

static struct sp_set *within(const sp_val *list, const struct sp_set *keep)
{
	struct sp_set *found = sp_set_new();
	sp_val *item;

	SPV_LIST_FOREACH(list, item) {
		if (spv_is_str(item) && sp_set_has(keep, spv_as_str(item)))
			sp_set_add(found, spv_as_str(item));
	}

	return found;
}

/**
 * @brief Scores what a policy chose against the labels.
 *
 * Only eligible skills count, on either side of the labels.
 *
 * @param rows    Rows of skill_gate_bench_evaluate().
 * @param picks   What the policy chose for each row, in the same order
 *                (struct sp_strv *).
 * @param tokens  Dict, skill id -> token cost of its document.
 * @return A dict: "precision", "recall" (1.0 when nothing was chosen or
 *         relevant), "false_inclusions", "false_exclusions", "average" and
 *         "maximum" skills per selection, "tokens" per selection and
 *         "mistakes", one line per wrong inclusion or miss; NULL with a
 *         pending error on failure.
 * @exception ZeroDivisionError when there is no row.
 * @exception KeyError when a chosen skill has no token cost.
 */

sp_val *skill_gate_bench_tally(const sp_val *rows, const struct sp_vec *picks,
			       const sp_val *tokens)
{
	int64_t truth = 0, false_in = 0, false_out = 0, maximum = 0, total = 0;
	sp_val *mistakes = spv_list(), *row;
	double cost = 0;
	size_t r = 0, i;

	SPV_LIST_FOREACH(rows, row) {
		const struct sp_strv *picked = static_cast<const struct sp_strv*>(r < picks->len ? picks->items[r] : sp_strv_new());
		struct sp_set *eligible = sp_set_from_strv(spv_to_strv(spv_get(row, "eligible")));
		sp_val *c = spv_get(row, "case");
		struct sp_set *relevant = within(spv_get(c, "relevant"), eligible);
		struct sp_set *irrelevant = within(spv_get(c, "irrelevant"), eligible);
		struct sp_set *chosen = sp_set_from_strv(picked);
		struct sp_strv *wrong, *missed, *members;
		char *where;

		wrong = sp_set_sorted(sp_set_intersection(chosen, irrelevant));
		missed = sp_set_sorted(sp_set_difference(relevant, chosen));
		truth += (int64_t)sp_set_len(sp_set_intersection(chosen, relevant));
		false_in += (int64_t)wrong->len;
		false_out += (int64_t)missed->len;
		total += (int64_t)sp_set_len(chosen);

		if (r == 0 || (int64_t)sp_set_len(chosen) > maximum)
			maximum = (int64_t)sp_set_len(chosen);

		members = sp_set_items(chosen);

		for (i = 0; i < members->len; i++) {
			if (!spv_has(tokens, members->items[i]))
				return static_cast<sp_val*>(sp_raise(&KeyError, "%s", sp_repr(members->items[i])));

			cost += (double)spv_get_int(tokens, members->items[i], 0);
		}

		where = sp_fmt("%s/%s", spv_to_str(spv_get(c, "id")),
			       spv_to_str(spv_get(row, "phase")));

		for (i = 0; i < wrong->len; i++)
			spv_append(mistakes, spv_str(sp_fmt("%s: included %s", where, wrong->items[i])));

		for (i = 0; i < missed->len; i++)
			spv_append(mistakes, spv_str(sp_fmt("%s: missed %s", where, missed->items[i])));

		r++;
	}

	if (!r)
		return static_cast<sp_val*>(sp_raise(&ZeroDivisionError, "division by zero"));

	return spv_dict_of(
		"precision",
		spv_float(truth + false_in ? (double)truth / (double)(truth + false_in) : 1.0),
		"recall",
		spv_float(truth + false_out ? (double)truth / (double)(truth + false_out) : 1.0),
		"false_inclusions", spv_int(false_in), "false_exclusions", spv_int(false_out),
		"average", spv_float((double)total / (double)r), "maximum", spv_int(maximum),
		"tokens", spv_float(cost / (double)r), "mistakes", mistakes, NULL);
}

/**
 * @brief One policy the bench compares.
 */

struct policy {
	const char *label;
	const char *name;
	sp_val *threshold; /**< A float, or NULL. */
	sp_val *cap;       /**< An int, or NULL for no cap. */
};

/**
 * @brief Adds a policy to the list compared.
 *
 * @param policies  struct policy *.
 * @param label     Line label.
 * @param name      "current", "metadata" or "all".
 * @param threshold Distance kept, a float; NULL for none.
 * @param cap       Skills kept at most, an int; NULL for no cap.
 */

static void add_policy(struct sp_vec *policies, const char *label, const char *name,
		       sp_val *threshold, sp_val *cap)
{
	struct policy *policy = SP_NEW(struct policy);

	policy->label = label;
	policy->name = name;
	policy->threshold = threshold;
	policy->cap = cap;
	sp_vec_push(policies, policy);
}

/**
 * @brief Reads a JSON file.
 *
 * @param path  The file.
 * @return The value; NULL with a pending error.
 */

static sp_val *load_json(const char *path)
{
	char *text = sp_fs_read_text(path);
	sp_val *value;

	if (!text)
		return NULL;

	value = sp_json_loads(text);

	return value || sp_err() ? value : spv_dict();
}

/**
 * @brief Orders two doubles held in sp_val floats.
 *
 * @param a    First value.
 * @param b    Second value.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int compare_floats(const void *a, const void *b, void *ctx)
{
	double x = spv_as_float(static_cast<const sp_val*>(a), 0), y = spv_as_float(static_cast<const sp_val*>(b), 0);

	return (x > y) - (x < y);
}

/**
 * @brief Runs the bench with its parsed options.
 *
 * @param args  The options.
 * @return 0; -1 with a pending error on failure.
 */

static int run(const sp_val *args)
{
	static const double thresholds[] = { 0.65, 0.75, 0.85 };
	static const int64_t caps[] = { 2, 3, 0 };
	const char *projects_file = sp_args_get_str(args, "projects");
	struct sp_vec *library, *policies = sp_vec_new();
	sp_val *spec, *projects, *tokens = spv_dict(), *rows, *row, *ms = spv_list();
	int64_t with_triggers = 0, top[3] = { 0, 0, 0 }, relevant_total = 0;
	size_t i, t, c;

	spec = load_json(sp_args_get_str(args, "cases"));

	if (!spec)
		return -1;

	projects = projects_file ? load_json(projects_file) : spv_dict();

	if (!projects)
		return -1;

	library = skill_library_load_library(sp_args_get_str(args, "skills"));

	if (!library)
		return -1;

	for (i = 0; i < library->len; i++) {
		const struct skill *skill = static_cast<const struct skill*>(library->items[i]);

		spv_set_int(tokens, skill_id(skill),
			    context_selection_estimate_tokens(skill_document(skill)));

		if (skill_gate_bench_triggers(skill)->len)
			with_triggers++;
	}

	rows = skill_gate_bench_evaluate(spec, library, projects, mini_lm_new());

	if (!rows)
		return -1;

	add_policy(policies, "current (0.55, cap 2)", "current",
		   spv_float(SKILL_GATE_BENCH_DISTANCE), spv_int(SKILL_GATE_BENCH_CAP));
	add_policy(policies, "current gate, no cap", "current",
		   spv_float(SKILL_GATE_BENCH_DISTANCE), NULL);

	for (t = 0; t < SP_ARRAY_LEN(thresholds); t++) {
		for (c = 0; c < SP_ARRAY_LEN(caps); c++)
			add_policy(policies,
				   sp_fmt("relaxed (%s, cap %s)", sp_float_repr(thresholds[t]),
					  caps[c] ? sp_int_str(caps[c]) : "none"),
				   "current", spv_float(thresholds[t]),
				   caps[c] ? spv_int(caps[c]) : NULL);
	}

	add_policy(policies, "metadata, cap 2", "metadata", spv_float(SKILL_GATE_BENCH_DISTANCE),
		   spv_int(SKILL_GATE_BENCH_CAP));
	add_policy(policies, "metadata, no cap", "metadata", spv_float(SKILL_GATE_BENCH_DISTANCE),
		   NULL);
	add_policy(policies, "all eligible, cap 2", "all", NULL, spv_int(SKILL_GATE_BENCH_CAP));
	add_policy(policies, "all eligible, no cap", "all", NULL, NULL);

	printf("%zu cases, %zu selections, %zu skills, %lld with triggers\n",
	       spv_len(spv_get(spec, "cases")), spv_len(rows), library->len,
	       (long long)with_triggers);

	for (i = 0; i < policies->len; i++) {
		const struct policy *policy = static_cast<const struct policy*>(policies->items[i]);
		struct sp_vec *picks = sp_vec_new();
		sp_val *result, *mistake;
		bool reference;

		SPV_LIST_FOREACH(rows, row) {
			struct sp_strv *chosen = skill_gate_bench_choose(row, policy->name, library,
									 policy->threshold,
									 policy->cap);

			if (!chosen)
				return -1;

			sp_vec_push(picks, chosen);
		}

		result = skill_gate_bench_tally(rows, picks, tokens);

		if (!result)
			return -1;

		printf("  %-28s precision %.3f  recall %.3f  false+ %lld  false- %lld  "
		       "skills avg %.2f max %lld  tokens/turn %.0f\n",
		       policy->label, spv_get_float(result, "precision", 0),
		       spv_get_float(result, "recall", 0),
		       (long long)spv_get_int(result, "false_inclusions", 0),
		       (long long)spv_get_int(result, "false_exclusions", 0),
		       spv_get_float(result, "average", 0),
		       (long long)spv_get_int(result, "maximum", 0),
		       spv_get_float(result, "tokens", 0));

		reference = (sp_streq(policy->name, "current") || sp_streq(policy->name, "metadata")) &&
			    policy->cap && spv_as_int(policy->cap, 0) == SKILL_GATE_BENCH_CAP &&
			    policy->threshold &&
			    spv_as_float(policy->threshold, 0) == SKILL_GATE_BENCH_DISTANCE;

		if (sp_args_get_bool(args, "details") || reference) {
			SPV_LIST_FOREACH(spv_get(result, "mistakes"), mistake)
				printf("       %s\n", spv_as_str(mistake));
		}
	}

	/* Rank quality: where the relevant eligible skills sit by distance. */

	SPV_LIST_FOREACH(rows, row) {
		sp_val *ranked = nearest_first(spv_get(row, "eligible"), spv_get(row, "distance"));
		struct sp_set *eligible = sp_set_from_strv(spv_to_strv(spv_get(row, "eligible")));
		struct sp_set *relevant = within(spv_get(spv_get(row, "case"), "relevant"), eligible);
		int k;

		relevant_total += (int64_t)sp_set_len(relevant);

		for (k = 1; k <= 3; k++)
			top[k - 1] += (int64_t)sp_set_len(within(spv_slice(ranked, 0, k), relevant));
	}

	printf("  rank of relevant eligible skills by MiniLM distance: in top-1 %lld/%lld, "
	       "in top-2 %lld/%lld, in top-3 %lld/%lld\n",
	       (long long)top[0], (long long)relevant_total, (long long)top[1],
	       (long long)relevant_total, (long long)top[2], (long long)relevant_total);
	printf("  per selection (eligible skill=distance, * relevant, x irrelevant):\n");

	SPV_LIST_FOREACH(rows, row) {
		sp_val *c_ = spv_get(row, "case"), *marks = spv_dict(), *item;
		sp_val *distance = spv_get(row, "distance");
		struct sp_strv *shown = sp_strv_new();

		SPV_LIST_FOREACH(spv_get(c_, "relevant"), item)
			spv_set_str(marks, spv_to_str(item), "*");

		SPV_LIST_FOREACH(spv_get(c_, "irrelevant"), item)
			spv_set_str(marks, spv_to_str(item), "x");

		SPV_LIST_FOREACH(nearest_first(spv_get(row, "eligible"), distance), item) {
			const char *id = spv_as_str(item);
			char *head, *name;

			if (!sp_partition(id, ":", &head, &name))
				return SP_RAISE_INT(&IndexError, "list index out of range");

			sp_strv_push(shown, sp_fmt("%s%s=%.2f", name, sp_or(spv_get_str(marks, id), ""),
						   spv_get_float(distance, id, 0)));
		}

		printf("    %s/%s: %s\n", spv_to_str(spv_get(c_, "id")),
		       spv_to_str(spv_get(row, "phase")),
		       shown->len ? sp_join(", ", shown) : "(none eligible)");
		spv_append(ms, spv_get(row, "ms"));
	}

	printf("  skill tokens: %s\n", spv_repr(tokens));
	spv_sort(ms, compare_floats, NULL);
	printf("  selection ms (eligibility + distances, warm model): median %.1f\n",
	       spv_as_float(spv_at(ms, (int64_t)(spv_len(ms) / 2)), 0));

	return 0;
}

/**
 * @brief Entry point of the skill gate bench.
 *
 * Options: --skills DIR, --cases FILE, --projects FILE, --details. Prints
 * one line per policy, the mistakes of the reference policies (of all with
 * --details), the rank of the relevant skills, and every selection.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return 0 on success, 2 on a usage error, 1 when the bench fails.
 */

int skill_gate_bench_main(int argc, char **argv)
{
	struct sp_args *parser = sp_args_new(SP_TEMP(struct sp_args_parser_opt, {
		.description = "Labelled benchmark for the skill gate: which skills a turn is "
			       "offered." }));
	sp_val *args;
	int status;

	sp_args_add(parser, "--skills", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_str(sp_path_join(skill_gate_bench_here(), "fixture", NULL)) }));
	sp_args_add(parser, "--cases", SP_TEMP(struct sp_args_opt, {
		.dflt = spv_str(sp_path_join(skill_gate_bench_here(), "cases.json", NULL)) }));
	sp_args_add(parser, "--projects", NULL);
	sp_args_add(parser, "--details", SP_TEMP(struct sp_args_opt, { .action = SP_ARGS_STORE_TRUE }));
	args = sp_args_parse_argv(parser, argc, argv);

	if (!args)
		return sp_args_exit_code();

	status = run(args);
	fflush(stdout);

	if (status < 0) {
		fprintf(stderr, "%s\n", sp_err_format());

		return 1;
	}

	return 0;
}
